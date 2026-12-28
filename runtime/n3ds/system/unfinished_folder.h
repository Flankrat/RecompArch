// SPDX-License-Identifier: GPL-3.0-or-later
// The folder for a console's unfinished saves (Azahar's core/recomparch/saving.h, StartSaves, which empties it first).
// The same game can run twice at once, in two hubs: then each has a folder of its own, or the second one would throw away
// what the first is just writing. Whoever has a folder holds the lock on the file beside it. The system takes that lock
// back when the process ends, however it ends, so the next one to start gets the folder and clears it up.
#pragma once

#include <filesystem>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace n3ds
{
class UnfinishedFolder
{
public:
    // user: the folder with the game's memory card and save
    explicit UnfinishedFolder(const std::filesystem::path& user)
    {
        std::error_code e;
        std::filesystem::create_directories(user, e);
        for (int i = 0; i < 100; i++)
        {
            m_path = user / ("unfinished" + (i ? "-" + std::to_string(i + 1) : std::string()));
            std::filesystem::path lock = m_path;
            lock += ".lock";
            if (Take(lock)) return;
        }
        m_path.clear();
    }
    ~UnfinishedFolder()
    {
#ifdef _WIN32
        if (m_lock != INVALID_HANDLE_VALUE) CloseHandle(m_lock);
#else
        if (m_lock >= 0) close(m_lock);
#endif
    }
    UnfinishedFolder(const UnfinishedFolder&) = delete;
    UnfinishedFolder& operator=(const UnfinishedFolder&) = delete;

    // Empty: none could be had (nothing can be written there)
    const std::filesystem::path& Path() const { return m_path; }

private:
#ifdef _WIN32
    bool Take(const std::filesystem::path& file)
    {
        m_lock = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        return m_lock != INVALID_HANDLE_VALUE;
    }
    HANDLE m_lock = INVALID_HANDLE_VALUE;
#else
    bool Take(const std::filesystem::path& file)
    {
        m_lock = open(file.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (m_lock >= 0 && flock(m_lock, LOCK_EX | LOCK_NB) == 0) return true;
        if (m_lock >= 0) close(m_lock);
        m_lock = -1;
        return false;
    }
    int m_lock = -1;
#endif
    std::filesystem::path m_path;
};
}   // namespace n3ds
