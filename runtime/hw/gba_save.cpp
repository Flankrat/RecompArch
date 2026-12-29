// SPDX-License-Identifier: GPL-3.0-or-later
// See gba_save.h.
#include "gba_save.h"

#ifdef RECOMP_HAS_MGBA

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <system_error>
#include <vector>

#include <mgba-util/vfs.h>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kRoom = 1 << 20;   // (a cartridge holds 128 KB at most, and mGBA adds its clock's 16 bytes)

struct SaveFile : VFile
{
    fs::path path;
    std::function<void(bool)> told;
    std::function<void(const SaveFileFound&)> found;
    std::unique_ptr<uint8_t[]> room{ new uint8_t[kRoom]() };   // never moves: the game holds its address
    size_t size = 0, at = 0;
    std::vector<uint8_t> stored;    // what the file on disk holds
    bool failed = false;

    bool Load()
    {
        std::error_code ec;
        // (a link to somewhere else stays one)
        if (const fs::path real = fs::canonical(path, ec); !ec) path = real;
        // (what versions before platform/save_file.h left when they were ended in the middle of a write)
        fs::path left = path;
        left += ".tmp";
        if (std::error_code e; fs::is_regular_file(fs::symlink_status(left, e)) && fs::last_write_time(left, e) < fs::file_time_type::clock::now() - std::chrono::minutes(10) && !e)
            fs::remove(left, e);
        fs::path from = path;
        for (const SaveFileFound& s : SaveFile_Recover(path))
        {
            if (s.state == SaveFileFound::Waiting) from = s.file;
            if (found) found(s);
        }
        const uintmax_t length = fs::file_size(from, ec);
        if (!ec && length > kRoom) return false;
        std::vector<uint8_t> bytes;
        bool there = false;
        if (!SaveFile_Read(from, bytes, &there)) return !there;
        std::copy(bytes.begin(), bytes.end(), room.get());
        size = bytes.size();
        if (from == path) stored = std::move(bytes);   // (else it still has to get there)
        return true;
    }

    bool Store()
    {
        const SaveWriting writing;   // (from the comparison to what is remembered: platform/save_gate.h)
        if (stored.size() == size && std::equal(stored.begin(), stored.end(), room.get()))
        {
            // (the last write was blocked, and the game has put back since what the file holds, by deleting its save, say: what waits
            // beside the file is out of date and mustn't be the save at the next start)
            if (!failed) return true;
            SaveFile_Forget(path);
            failed = false;
            if (told) told(true);
            return true;
        }
        // whole or not at all; one that another program blocks stays beside the old save, and Load finds it (platform/save_file.h).
        // (waited for once: the game stands still meanwhile)
        const bool good = SaveFile_Replace(path, room.get(), size, nullptr, { .keep = true, .wait_ms = failed ? 100 : 1000 });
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

VFile* GbaSave_Open(const fs::path& path, std::function<void(bool)> told, std::function<void(const SaveFileFound&)> found)
{
    auto s = std::make_unique<SaveFile>();
    s->path = path;
    s->told = std::move(told);
    s->found = std::move(found);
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
