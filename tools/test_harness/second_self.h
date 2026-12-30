// SPDX-License-Identifier: GPL-3.0-or-later
// A test program that starts itself a second time and ends that by force, at any moment, as a crash or a power cut would.
//
//   SecondSelf p("--play", folder);     this program again, with that one argument, in that folder (its current_path())
//   p.Runs()                            is it still there?
//   p.End()                             ended at once: none of its code runs any more
#pragma once

#include <filesystem>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "../../runtime/platform/self_path.h"

#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

class SecondSelf
{
public:
    SecondSelf(const char* argument, const std::filesystem::path& folder)
    {
#ifdef _WIN32
        wchar_t self[MAX_PATH * 4];
        GetModuleFileNameW(nullptr, self, MAX_PATH * 4);
        std::wstring line = L"\"" + std::wstring(self) + L"\" " + std::filesystem::path(argument).wstring();
        STARTUPINFOW si = {};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &si, &pi)) return;
        CloseHandle(pi.hThread);
        m_process = pi.hProcess;
#else
        const std::filesystem::path self = Platform_SelfPath();
        m_process = fork();
        if (m_process) return;
        if (!chdir(folder.c_str())) execl(self.c_str(), "test", argument, (char*)nullptr);
        _exit(127);
#endif
    }
    ~SecondSelf() { End(); }
    SecondSelf(const SecondSelf&) = delete;
    SecondSelf& operator=(const SecondSelf&) = delete;

#ifdef _WIN32
    bool Runs() const { return m_process && WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT; }
    void End()
    {
        if (!m_process) return;
        TerminateProcess(m_process, 9);
        WaitForSingleObject(m_process, INFINITE);
        CloseHandle(m_process);
        m_process = nullptr;
    }

private:
    HANDLE m_process = nullptr;
#else
    bool Runs() const
    {
        siginfo_t info{};
        return m_process > 0 && waitid(P_PID, (id_t)m_process, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0;
    }
    void End()
    {
        if (m_process <= 0) return;
        kill(m_process, SIGKILL);
        waitpid(m_process, nullptr, 0);
        m_process = -1;
    }

private:
    pid_t m_process = -1;
#endif
};
