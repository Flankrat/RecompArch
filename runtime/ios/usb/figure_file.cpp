// SPDX-License-Identifier: GPL-3.0-or-later
// A player's figure file (figure_file.h).
#include "figure_file.h"
#include "platform/save_gate.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include "../../platform/full_sync.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr size_t kSector = 0x40, kAccess = 0x36;   // a tag's sectors, and where the access bits are in one
constexpr uintmax_t kLargest = 4096;               // (a figure is 1024 or 320 bytes; a program that copies tags may add some)

bool SectorEnds(const uint8_t* a)
{
    if (a[0] == a[1] && a[1] == a[2] && (a[0] == 0x00 || a[0] == 0xFF)) return true;
    // three groups of four bits, C1 to C3, each there as it is and inverted
    const int c1 = a[1] >> 4, c2 = a[2] & 15, c3 = a[2] >> 4;
    return (a[0] & 15) == (c1 ^ 15) && a[0] >> 4 == (c2 ^ 15) && (a[1] & 15) == (c3 ^ 15);
}

// Writes all of data to a new file and puts it on the disk
bool WriteNew(const fs::path& path, const std::vector<uint8_t>& data, const fs::path& like)
{
#ifdef _WIN32
    (void)like;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    bool good = ::WriteFile(h, data.data(), (DWORD)data.size(), &done, nullptr) && done == data.size();
    good = FlushFileBuffers(h) && good;
    return CloseHandle(h) && good;
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    struct stat st;
    if (::stat(like.c_str(), &st) == 0) (void)!::fchmod(fd, st.st_mode & 07777);   // (who may read it stays as it was)
    bool good = true;
    for (size_t at = 0; good && at < data.size();)
    {
        const ssize_t done = ::write(fd, data.data() + at, data.size() - at);
        if (done < 0 && errno == EINTR) continue;
        good = done > 0;
        if (good) at += (size_t)done;
    }
    good = (FullSync(fd) == 0 || errno == EINVAL) && good;   // (EINVAL: a file system without it)
    return ::close(fd) == 0 && good;                        // (a full disk may only show here)
#endif
}
}   // namespace

bool FigureFile::LooksRight(const std::vector<uint8_t>& data, size_t figureSize)
{
    if (data.size() < figureSize || data.size() > kLargest) return false;
    if (std::all_of(data.begin(), data.begin() + 16, [&](uint8_t b) { return b == data[0]; })) return false;
    for (size_t at = 0; at + kSector <= figureSize; at += kSector)
        if (!SectorEnds(&data[at + kAccess])) return false;
    return true;
}

std::shared_ptr<FigureFile> FigureFile::Open(const fs::path& path, size_t figureSize, Told told, std::string& why)
{
    auto file = std::make_shared<FigureFile>();
    std::error_code ec;
    file->m_path = fs::canonical(path, ec);   // (a link stays one: the file it leads to is written)
    // (a file that may not be written is refused now, not when the game saves)
    std::fstream f;
    if (!ec && fs::is_regular_file(file->m_path, ec)) f.open(file->m_path, std::ios::in | std::ios::out | std::ios::binary);
    if (!f.is_open())
    {
        why = "can't open the file for reading and writing";
        return nullptr;
    }
    const uintmax_t size = fs::file_size(file->m_path, ec);
    if (!ec && size < figureSize)
    {
        why = "the file is too small";
        return nullptr;
    }
    if (!ec && size <= kLargest)
    {
        file->m_data.resize((size_t)size);
        if (!f.read((char*)file->m_data.data(), (std::streamsize)size))
        {
            why = "the file can't be read";
            return nullptr;
        }
    }
    if (!LooksRight(file->m_data, figureSize))
    {
        why = "this doesn't look like a figure file, so it isn't used";
        return nullptr;
    }
    file->m_told = std::move(told);
    return file;
}

void FigureFile::Read(size_t at, void* to, size_t size) const
{
    std::lock_guard g(m_lock);
    std::memcpy(to, m_data.data() + at, size);
}

void FigureFile::Write(size_t at, const void* from, size_t size)
{
    std::lock_guard g(m_lock);
    if (std::memcmp(m_data.data() + at, from, size))
    {
        std::memcpy(m_data.data() + at, from, size);
        m_changed = true;
        Store();
    }
    m_written = true;
    m_lastWrite = std::chrono::steady_clock::now();
}

bool FigureFile::Written() const
{
    std::lock_guard g(m_lock);
    return m_written;
}

bool FigureFile::WrittenWithin(std::chrono::milliseconds time) const
{
    std::lock_guard g(m_lock);
    return m_written && std::chrono::steady_clock::now() - m_lastWrite < time;
}

bool FigureFile::Save()
{
    std::lock_guard g(m_lock);
    return !m_changed || Store();
}

void FigureFile::Forget()
{
    std::lock_guard g(m_lock);
    m_changed = false;
}

bool FigureFile::Is(const fs::path& other) const
{
    std::error_code ec;
    if (fs::equivalent(m_path, other, ec) && !ec) return true;
    const fs::path real = fs::weakly_canonical(other, ec);
    return !ec && real == m_path;
}

bool FigureFile::Store()
{
    const SaveWriting writing;   // (platform/save_gate.h)
    fs::path beside = m_path;
    beside += ".tmp";
    std::error_code ec;
    // (left by a crash: a file or a link goes; a folder of that name is somebody else's)
    const fs::file_status st = fs::symlink_status(beside, ec);
    if (fs::is_regular_file(st) || fs::is_symlink(st)) fs::remove(beside, ec);
    bool good = !fs::is_directory(st);
    if (good)
    {
        good = WriteNew(beside, m_data, m_path);
        if (good)
        {
            fs::rename(beside, m_path, ec);
#ifdef _WIN32
            // (a virus scanner or a backup program may hold the old file for a moment)
            for (int i = 0; ec && i < 10; i++)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                fs::rename(beside, m_path, ec);
            }
#endif
            good = !ec;
        }
        if (!good) fs::remove(beside, ec);
    }
#ifndef _WIN32
    // (the new name on the disk too; NTFS keeps a log of its own)
    if (good)
        if (const int dir = ::open(m_path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dir >= 0)
        {
            FullSync(dir);
            ::close(dir);
        }
#endif
    m_changed = !good;
    const bool tell = good == m_failed;
    m_failed = !good;
    if (tell && m_told) m_told(good);
    return good;
}
