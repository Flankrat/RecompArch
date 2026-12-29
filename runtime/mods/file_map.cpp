// SPDX-License-Identifier: GPL-3.0-or-later
#include "file_map.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#endif

namespace fs = std::filesystem;

#ifdef _WIN32
namespace
{
std::string LastError(const char* what)
{
    return std::string(what) + " (error " + std::to_string(GetLastError()) + ")";
}
}   // namespace

bool FileMap::OpenRead(const fs::path& path, std::string& error)
{
    Close();
    file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE)
    {
        file_ = nullptr;
        error = LastError("cannot open the file");
        return false;
    }
    LARGE_INTEGER size;
    GetFileSizeEx(file_, &size);
    size_ = (uint64_t)size.QuadPart;
    writable_ = false;
    return Map(false, error);
}

bool FileMap::Create(const fs::path& path, uint64_t size, std::string& error)
{
    Close();
    // a temporary file: deleted when closed, even if the program ends early
    file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file_ == INVALID_HANDLE_VALUE)
    {
        file_ = nullptr;
        error = LastError("cannot create a temporary file");
        return false;
    }
    writable_ = true;
    if (!Resize(size))
    {
        error = "not enough disk space for a temporary file of " + std::to_string(size >> 20) + " MB";
        Close();
        return false;
    }
    return true;
}

bool FileMap::Map(bool write, std::string& error)
{
    if (!size_) return true;   // nothing to map (an empty file)
    mapping_ = CreateFileMappingW(file_, nullptr, write ? PAGE_READWRITE : PAGE_READONLY, (DWORD)(size_ >> 32),
                                  (DWORD)size_, nullptr);
    if (!mapping_)
    {
        error = LastError("cannot map the file");
        return false;
    }
    data_ = (uint8_t*)MapViewOfFile(mapping_, write ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, 0);
    if (!data_)
    {
        error = LastError("cannot map the file");
        CloseHandle(mapping_);
        mapping_ = nullptr;
        return false;
    }
    return true;
}

void FileMap::Unmap()
{
    if (data_) UnmapViewOfFile(data_);
    if (mapping_) CloseHandle(mapping_);
    data_ = nullptr;
    mapping_ = nullptr;
}

void FileMap::Close()
{
    Unmap();
    if (file_) CloseHandle(file_);
    file_ = nullptr;
    size_ = 0;
}

uint8_t* FileMap::Resize(uint64_t n)
{
    if (!file_ || !writable_) return nullptr;
    Unmap();
    // the file's new length: new bytes read as zeros
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)n;
    if (!SetFilePointerEx(file_, at, nullptr, FILE_BEGIN) || !SetEndOfFile(file_)) return nullptr;
    size_ = n;
    std::string error;
    if (!Map(true, error)) return nullptr;
    return n ? data_ : reinterpret_cast<uint8_t*>(this);   // non-null for an empty file: it worked
}

uint64_t FileMap_TotalMemory()
{
    MEMORYSTATUSEX m{ sizeof(m) };
    return GlobalMemoryStatusEx(&m) ? m.ullTotalPhys : 0;
}

#else   // Linux

bool FileMap::OpenRead(const fs::path& path, std::string& error)
{
    Close();
    fd_ = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0)
    {
        error = std::string("cannot open the file: ") + strerror(errno);
        return false;
    }
    struct stat st;
    fstat(fd_, &st);
    size_ = (uint64_t)st.st_size;
    writable_ = false;
    return Map(false, error);
}

// (the disk or the user's quota is full, or the file would pass the largest size allowed)
static bool IsOutOfSpace(int err)
{
    return err == ENOSPC || err == EDQUOT || err == EFBIG;
}

bool FileMap::Create(const fs::path& path, uint64_t size, std::string& error)
{
    Close();
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd_ < 0)
    {
        error = std::string("cannot create a temporary file: ") + strerror(errno);
        return false;
    }
    unlink(path.c_str());   // a temporary file: gone once closed
    writable_ = true;
    bool sized = Resize(size) != nullptr;
    if (!sized && !IsOutOfSpace(resizeError_))
    {
        // Some file systems (WSL's drvfs and other 9p mounts of Windows drives) will not change
        // the length of a file whose name is gone. Start again with a file that keeps its name
        // while it is open; Close removes it.
        close(fd_);
        fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd_ < 0)
        {
            error = std::string("cannot create a temporary file: ") + strerror(errno);
            return false;
        }
        namedPath_ = path;
        size_ = 0;
        sized = Resize(size) != nullptr;
    }
    if (!sized)
    {
        error = IsOutOfSpace(resizeError_)
                    ? "not enough disk space for a temporary file of " + std::to_string(size >> 20) + " MB"
                    : "cannot make a temporary file of " + std::to_string(size >> 20) + " MB: " + strerror(resizeError_);
        Close();
        return false;
    }
    return true;
}

bool FileMap::Map(bool write, std::string& error)
{
    if (!size_) return true;
    void* p = mmap(nullptr, size_, write ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED)
    {
        error = std::string("cannot map the file: ") + strerror(errno);
        return false;
    }
    data_ = (uint8_t*)p;
    return true;
}

void FileMap::Unmap()
{
    if (data_) munmap(data_, size_);
    data_ = nullptr;
}

void FileMap::Close()
{
    Unmap();
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    size_ = 0;
    // (a temporary file that had to keep its name: see Create)
    if (!namedPath_.empty()) unlink(namedPath_.c_str());
    namedPath_.clear();
}

#ifdef __APPLE__
// macOS has no posix_fallocate; its own request reserves `bytes` more after what the file has on
// disk. A file system that can't reserve (a network share) is no error: the file is just sparse.
static int posix_fallocate(int fd, off_t, off_t bytes)
{
    fstore_t want{};
    want.fst_flags = F_ALLOCATEALL;
    want.fst_posmode = F_PEOFPOSMODE;
    want.fst_length = bytes;
    if (fcntl(fd, F_PREALLOCATE, &want) != -1) return 0;
    return errno == ENOSPC || errno == EDQUOT || errno == EFBIG ? errno : 0;
}
#endif

uint8_t* FileMap::Resize(uint64_t n)
{
    if (fd_ < 0 || !writable_) return nullptr;
    Unmap();
    // posix_fallocate reserves the space now, so a full disk shows here and not as a crash
    // when the mapping is written
    resizeError_ = 0;
    if (ftruncate(fd_, (off_t)n) != 0)
    {
        resizeError_ = errno;
        return nullptr;
    }
    if (n > size_)
        if (const int e = posix_fallocate(fd_, (off_t)size_, (off_t)(n - size_)); e != 0)
        {
            resizeError_ = e;
            return nullptr;
        }
    size_ = n;
    std::string error;
    if (!Map(true, error))
    {
        resizeError_ = errno;
        return nullptr;
    }
    return n ? data_ : reinterpret_cast<uint8_t*>(this);
}

uint64_t FileMap_TotalMemory()
{
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && page > 0 ? (uint64_t)pages * (uint64_t)page : 0;
}
#endif
