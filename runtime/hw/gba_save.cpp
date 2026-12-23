// SPDX-License-Identifier: GPL-3.0-or-later
// See gba_save.h.
#include "gba_save.h"

#ifdef RECOMP_HAS_MGBA

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <vector>

#include <fcntl.h>
#include <mgba-util/vfs.h>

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

    bool Write() const
    {
        fs::path beside = path;
        beside += ".tmp";
        std::error_code ec;
        bool good = false;
        if (std::ofstream f(beside, std::ios::binary | std::ios::trunc); f)
        {
            f.write((const char*)room.get(), (std::streamsize)size);
            f.close();      // (the last bytes may only go out here, and fail)
            good = !f.fail();
            if (good) fs::rename(beside, path, ec);
            if (std::error_code any; !good || ec) fs::remove(beside, any);
        }
        return good && !ec;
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
