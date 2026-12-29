// SPDX-License-Identifier: GPL-3.0-or-later
// See gba_save.h.
#include "gba_save.h"
#include "platform/save_gate.h"

#ifdef RECOMP_HAS_MGBA

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <mgba-util/vfs.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr size_t kRoom = 1 << 20;   // (a cartridge holds 128 KB at most, and mGBA adds its clock's 16 bytes)

struct SaveFile : VFile
{
    fs::path path;
    std::function<void(bool)> told;
    std::unique_ptr<uint8_t[]> room{ new uint8_t[kRoom]() };   // never moves: the game holds its address
    size_t size = 0, at = 0;
    std::vector<uint8_t> stored;    // what the file on disk holds
    bool failed = false;

    bool Load()
    {
        std::error_code ec;
        // (a link to somewhere else stays one)
        if (const fs::path real = fs::canonical(path, ec); !ec) path = real;
        const bool there = fs::exists(path, ec);
        if (ec) return false;
        if (!there) return true;
        const uintmax_t length = fs::file_size(path, ec);
        if (ec || length > kRoom) return false;
        std::ifstream f(path, std::ios::binary);
        if (!f || (length && !f.read((char*)room.get(), (std::streamsize)length))) return false;
        size = (size_t)length;
        stored.assign(room.get(), room.get() + size);
        return true;
    }

    // Written to <save>.tmp, put on the disk itself, then renamed over the save: a full disk, a crash or a power cut never leaves
    // half a save. Without the sync a rename can reach the disk before the data does (ext4, NTFS and others allow that order), so
    // after a power cut the save could be there but empty. Whatever lies at the .tmp name is removed first and the file is made new
    // (O_EXCL / CREATE_NEW): a link put there is never followed, so nothing outside the save folder can be written through it.
    // On any failure the .tmp is removed and the old save stays as it was.
    bool Write() const
    {
        const SaveWriting writing;   // (platform/save_gate.h)
        fs::path beside = path;
        beside += ".tmp";
        std::error_code ec;
        fs::remove(beside, ec);   // (a link is removed itself, not what it points to)
        const auto fail = [&] {
            std::error_code any;
            fs::remove(beside, any);
            return false;
        };
        const uint8_t* data = room.get();
        size_t left = size;
#ifdef _WIN32
        const HANDLE h = CreateFileW(beside.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool good = true;
        while (good && left)
        {
            DWORD done = 0;
            const DWORD chunk = (DWORD)(std::min)(left, (size_t)(1u << 30));
            good = ::WriteFile(h, data, chunk, &done, nullptr) && done == chunk;
            data += done, left -= done;
        }
        good = FlushFileBuffers(h) && good;   // (on the disk before it replaces the old save)
        good = CloseHandle(h) && good;
#else
        const int fd = ::open(beside.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) return false;
        bool good = true;
        while (good && left)
        {
            const ssize_t done = ::write(fd, data, left);
            if (done < 0 && errno == EINTR) continue;
            good = done > 0;
            if (good) data += done, left -= (size_t)done;
        }
        good = (fsync(fd) == 0 || errno == EINVAL) && good;   // (EINVAL: a file system that can't sync has nothing more to give)
        good = ::close(fd) == 0 && good;   // (a full disk or a quota may only show here; :: = the system's, not VFile's member)
#endif
        if (!good) return fail();
        const char* fault = std::getenv("RECOMP_GBA_SAVE_FAULT");   // tests only: "rename" fails the rename on purpose
        if (fault && !std::strcmp(fault, "rename")) ec = std::make_error_code(std::errc::io_error);
        else fs::rename(beside, path, ec);   // (replaces the old save in one step)
        if (ec) return fail();
#ifndef _WIN32
        // ...and the folder's list of names, so that the rename is on the disk too (NTFS keeps a log of renames itself)
        if (const int dir = ::open(path.parent_path().empty() ? "." : path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dir >= 0)
        {
            fsync(dir);
            ::close(dir);
        }
#endif
        return true;
    }

    bool Store()
    {
        if (stored.size() == size && std::equal(stored.begin(), stored.end(), room.get())) return true;
        const bool good = Write();
        if (good) stored.assign(room.get(), room.get() + size);
        if (good == failed && told) told(good);
        failed = !good;
        return good;
    }
};

SaveFile* Of(VFile* vf) { return static_cast<SaveFile*>(vf); }

bool Close(VFile* vf)
{
    const bool good = Of(vf)->Store();
    delete Of(vf);
    return good;
}

off_t Seek(VFile* vf, off_t offset, int whence)
{
    SaveFile* s = Of(vf);
    const int64_t to = (whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)s->at : (int64_t)s->size) + offset;
    if (to < 0 || to > (int64_t)kRoom) return -1;
    s->at = (size_t)to;
    return (off_t)to;
}

ssize_t Read(VFile* vf, void* buffer, size_t size)
{
    SaveFile* s = Of(vf);
    const size_t n = s->at < s->size ? (std::min)(size, s->size - s->at) : 0;
    memcpy(buffer, s->room.get() + s->at, n);
    s->at += n;
    return (ssize_t)n;
}

ssize_t ReadLine(VFile* vf, char* buffer, size_t size)
{
    size_t n = 0;
    while (n + 1 < size && Read(vf, buffer + n, 1) == 1)
        if (buffer[n++] == '\n') break;
    if (size) buffer[n] = 0;
    return (ssize_t)n;
}

// (mGBA writes its own additions this way, the cartridge's clock, right after a sync)
ssize_t WriteAt(VFile* vf, const void* buffer, size_t size)
{
    SaveFile* s = Of(vf);
    if (size > kRoom - s->at) return -1;
    memcpy(s->room.get() + s->at, buffer, size);
    s->at += size;
    s->size = (std::max)(s->size, s->at);
    s->Store();
    return (ssize_t)size;
}

void* Map(VFile* vf, size_t size, int flags)
{
    if (!size || size > kRoom) return nullptr;
    // (a map larger than the file doesn't make the file larger. Under mGBA it never comes to that: src/gba/savedata.c truncates the
    // file to the size it wants before every larger map. And mGBA's own files don't grow from a map either (a mapped file keeps its
    // length), so this file behaves the same; growing is Truncate's job)
    if (flags & MAP_WRITE) return Of(vf)->room.get();
    uint8_t* copy = new (std::nothrow) uint8_t[size];   // whatever is written there isn't kept
    if (copy) memcpy(copy, Of(vf)->room.get(), size);
    return copy;
}

void Unmap(VFile* vf, void* memory, size_t)
{
    if (memory != Of(vf)->room.get()) delete[] (uint8_t*)memory;
    else Of(vf)->Store();
}

void Truncate(VFile* vf, size_t size)
{
    SaveFile* s = Of(vf);
    size = (std::min)(size, kRoom);
    if (size < s->size) memset(s->room.get() + size, 0, s->size - size);
    s->size = size;
}

ssize_t Size(VFile* vf) { return (ssize_t)Of(vf)->size; }

bool Sync(VFile* vf, void* buffer, size_t size)
{
    SaveFile* s = Of(vf);
    if (buffer && buffer != s->room.get()) memcpy(s->room.get(), buffer, (std::min)(size, kRoom));   // (a copy of Map's: now it is kept)
    return s->Store();
}
}   // namespace

VFile* GbaSave_Open(const fs::path& path, std::function<void(bool)> told)
{
    auto s = std::make_unique<SaveFile>();
    s->path = path;
    s->told = std::move(told);
    if (!s->Load()) return nullptr;
    s->close = Close;
    s->seek = Seek;
    s->read = Read;
    s->readline = ReadLine;
    s->write = WriteAt;
    s->map = Map;
    s->unmap = Unmap;
    s->truncate = Truncate;
    s->VFile::size = Size;
    s->sync = Sync;
    return s.release();
}

#endif
