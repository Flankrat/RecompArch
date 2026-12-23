// SPDX-License-Identifier: GPL-3.0-or-later
// dc_saves.cpp: see dc_saves.h. The layout of a memory unit's tables: KallistiOS 06c34108, dc/vmufs.h
// (facts only), as DcVmu_Format uses it.
#include "dreamcast/dc_saves.h"

#include <algorithm>
#include <cstdio>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "dreamcast/dc_machine.h"

namespace fs = std::filesystem;
constexpr uint64_t QUIET = DC_CLOCK / 2, AGAIN = DC_CLOCK * 5;      // after the last write; after a failure

bool DcVmu_Whole(const std::vector<uint8_t>& data)
{
    constexpr uint32_t BLOCKS = 256, SIZE = 512, END = 0xFFFA;
    if (data.size() != BLOCKS * SIZE) return false;
    auto word = [&](uint32_t block, uint32_t at) { return uint32_t(data[block * SIZE + at] | data[block * SIZE + at + 1] << 8); };
    for (uint32_t i = 0; i < 16; i++)
        if (data[255 * SIZE + i] != 0x55) return false;
    const uint32_t table = word(255, 0x46), directory = word(255, 0x4A), directory_size = word(255, 0x4C);
    if (table >= 255 || directory >= 255 || !directory_size || directory_size > BLOCKS) return false;
    std::vector<bool> used(BLOCKS);
    used[255] = used[table] = true;
    // the blocks of a chain that must be `length` long; empty: it isn't
    auto chain = [&](uint32_t first, uint32_t length) {
        std::vector<uint32_t> out;
        for (uint32_t b = first; b < BLOCKS && !used[b] && out.size() < length; b = word(table, b * 2))
        {
            used[b] = true;
            out.push_back(b);
            if (word(table, b * 2) == END) return out.size() == length ? out : std::vector<uint32_t>();
        }
        return std::vector<uint32_t>();
    };
    const std::vector<uint32_t> pages = chain(directory, directory_size);
    if (pages.empty()) return false;
    for (const uint32_t page : pages)
        for (uint32_t at = 0; at < SIZE; at += 32)
        {
            const uint8_t kind = data[page * SIZE + at];
            if (!kind) continue;                    // free
            if (kind != 0x33 && kind != 0xCC) return false;         // data; a program for the unit itself
            const uint32_t length = word(page, at + 0x18);
            if (!length || chain(word(page, at + 2), length).empty()) return false;
        }
    return true;
}

static std::FILE* Open(const fs::path& p, bool write)
{
#ifdef _WIN32
    return _wfopen(p.c_str(), write ? L"wb" : L"rb");
#else
    return std::fopen(p.c_str(), write ? "wb" : "rb");
#endif
}
// The whole file, if it has at most `most` bytes
static bool ReadAll(const fs::path& p, std::vector<uint8_t>& out, size_t most)
{
    std::FILE* f = Open(p, false);
    if (!f) return false;
    out.resize(most + 1);
    out.resize(std::fread(out.data(), 1, out.size(), f));
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok && out.size() <= most;
}

fs::path DcSaveFile::Real(fs::path path)
{
    std::error_code e;
    if (!fs::is_symlink(fs::symlink_status(path, e))) return path;
    const fs::path to = fs::canonical(path, e);
    return e ? path : to;
}
fs::path DcSaveFile::Beside(const char* ending) const
{
    fs::path p = path_;
    p += ending;
    return p;
}
void DcSaveFile::Say(const std::string& line, const fs::path& file)
{
    if (!log_) return;
    const auto name = file.u8string();
    log_(line + ": " + std::string(name.begin(), name.end()));
}

bool DcSaveFile::Load(std::vector<uint8_t>& data)
{
    std::error_code e;
    const fs::file_status status = fs::status(path_, e);
    if (status.type() == fs::file_type::not_found) return false;
    std::vector<uint8_t> found;
    if (fs::is_regular_file(status) && ReadAll(path_, found, size_) && found.size() == size_)
    {
        old_whole_ = !whole_ || whole_(found);
        if (data.size() < size_) data = std::move(found);
        else std::copy(found.begin(), found.end(), data.begin());
        return true;
    }
    for (int i = 0; i < 1000; i++)                  // aside, under a name nobody has
    {
        const fs::path to = Beside((".damaged" + (i ? std::to_string(i) : std::string())).c_str());
        if (fs::exists(fs::symlink_status(to, e))) continue;
        e.clear();
        fs::rename(path_, to, e);
        if (e) break;
        Say("this save file can't be read; it was kept under another name, and the game starts with an empty one", to);
        return false;
    }
    locked_ = true;
    Say("this save file can't be read or moved: nothing will be saved until it is out of the way", path_);
    return false;
}

bool DcSaveFile::Put(const fs::path& to, const std::vector<uint8_t>& data)
{
    std::error_code e;
    if (to.has_parent_path()) fs::create_directories(to.parent_path(), e);
    fs::path part = to;
    part += ".new";
    bool ok = false;
    if (std::FILE* f = Open(part, true))
    {
        ok = std::fwrite(data.data(), 1, data.size(), f) == data.size() && !std::fflush(f);
#ifdef _WIN32
        ok = ok && !_commit(_fileno(f));            // on the disk, not only on its way there
#else
        ok = ok && !fsync(fileno(f));
#endif
        ok = !std::fclose(f) && ok;
        std::vector<uint8_t> back;
        ok = ok && ReadAll(part, back, data.size()) && back == data;
        if (ok)
        {
            e.clear();
            fs::rename(part, to, e);                // takes the old one's place in one step
            ok = !e;
        }
        if (!ok) fs::remove(part, e);
    }
    return ok;
}
bool DcSaveFile::Copy(const fs::path& to)
{
    std::error_code e;
    if (!fs::exists(path_, e)) return !e;           // nothing to keep yet
    std::vector<uint8_t> old;
    return ReadAll(path_, old, size_) && Put(to, old);
}

bool DcSaveFile::Store(const std::vector<uint8_t>& memory, bool keep_before)
{
    if (locked_) return false;
    if (memory.size() < size_) return Say("less than a whole file was handed over; nothing is saved", path_), false;
    const std::vector<uint8_t> data(memory.begin(), memory.begin() + ptrdiff_t(size_));
    const bool whole = !whole_ || whole_(data);
    if (!whole && old_whole_)
    {
        const fs::path to = Beside(".unfinished");
        const bool ok = Put(to, data);
        Say(ok ? "the memory unit's tables don't fit together; the last good file stays, this state was put beside it" : "can't write", to);
        return ok;
    }
    if (!backed_up_)
    {
        if (!Copy(Beside(".bak"))) return Say("the backup before the first change failed, so nothing is saved yet", Beside(".bak")), false;
        backed_up_ = true;
    }
    if (keep_before && !Copy(Beside(".before"))) return Say("can't write", Beside(".before")), false;
    if (!Put(path_, data)) return Say("saving failed; the file from before is still there", path_), false;
    old_whole_ = whole;
    std::error_code e;
    fs::remove(Beside(".unfinished"), e);           // a later, whole state is on the disk now
    return true;
}

void DcSaveFile::Tick(const std::vector<uint8_t>& data, bool& changed, uint64_t now)
{
    if (changed) changed = false, pending_ = true, last_write_ = now;
    if (now < last_write_) last_write_ = now, not_before_ = 0;      // the console has started again
    if (!pending_ || now < last_write_ + QUIET || now < not_before_) return;
    if (Store(data, false)) pending_ = false;
    else not_before_ = now + AGAIN;
}

bool DcSaveFile::Flush(const std::vector<uint8_t>& data, bool& changed, uint64_t now)
{
    if (changed) changed = false, pending_ = true, last_write_ = now;
    if (!pending_) return true;
    if (!Store(data, now < last_write_ + QUIET)) return false;
    pending_ = false;
    return true;
}
