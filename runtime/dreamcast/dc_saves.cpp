// SPDX-License-Identifier: GPL-3.0-or-later
// dc_saves.cpp: see dc_saves.h. The layout of a memory unit's tables: KallistiOS 06c34108, dc/vmufs.h
// (facts only), as DcVmu_Format uses it.
#include "dreamcast/dc_saves.h"

#include <algorithm>

#include "dreamcast/dc_machine.h"
#include "platform/save_file.h"

namespace fs = std::filesystem;
constexpr uint64_t QUIET = DC_CLOCK / 2, AGAIN = DC_CLOCK * 5;      // after the last write; after a failure
constexpr uint64_t BUSY = DC_CLOCK * 5;     // never quiet for so long: saved all the same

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
    fs::path from = path_;
    for (const SaveFileFound& f : SaveFile_Recover(path_))
    {
        if (f.state == SaveFileFound::Waiting) from = f.file;
        Say(f.state == SaveFileFound::Restored ? "a save that couldn't take its place the last time is there now"
            : f.state == SaveFileFound::Waiting ? "another program still has this save open; the newer one beside it is used"
                                                : "a save that couldn't take its place the last time isn't used, because the file was changed since; it was kept",
            f.state == SaveFileFound::Restored ? f.save : f.file);
    }
    std::vector<uint8_t> found;
    bool there = false;
    const bool read = SaveFile_Read(from, found, &there);
    good_.assign(data.begin(), data.begin() + ptrdiff_t(std::min(size_, data.size())));
    if (!there) return false;
    if (!read)
    {
        locked_ = true;
        Say("this save file can't be read", from);
        return false;
    }
    if (found.size() == size_)
    {
        old_whole_ = !whole_ || whole_(found);
        good_ = found;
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
    Say("this save file isn't one, and it can't be moved out of the way", path_);
    return false;
}

bool DcSaveFile::Put(const fs::path& to, const std::vector<uint8_t>& data, std::string* why)
{
    std::error_code e;
    if (to.has_parent_path()) fs::create_directories(to.parent_path(), e);
    // (only the save itself waits beside the old one: Load looks for that one alone)
    // (a short wait: this is the thread that plays, and at a stop five files may be in somebody's hands. It is tried again anyway)
    return SaveFile_Replace(to, data, why, {.keep = to == path_, .wait_ms = 100});
}
bool DcSaveFile::Copy(const fs::path& to)
{
    std::vector<uint8_t> old;
    bool there = false;
    if (!SaveFile_Read(path_, old, &there)) return !there;          // (nothing to keep yet)
    return Put(to, old);
}

bool DcSaveFile::Store(const std::vector<uint8_t>& memory, bool keep_before)
{
    if (locked_) return false;
    const SaveWriting writing;                      // (the copies and the save: platform/save_gate.h)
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
    if (std::string why; !Put(path_, data, &why)) return Say("saving failed, the file from before is still there: " + why, path_), false;
    old_whole_ = whole;
    good_ = data;
    std::error_code e;
    fs::remove(Beside(".unfinished"), e);           // a later, whole state is on the disk now
    return true;
}

void DcSaveFile::See(bool& changed, uint64_t now)
{
    if (now < last_write_) last_write_ = busy_since_ = now, not_before_ = 0;       // the console has started again
    if (!changed) return;
    if (!pending_) busy_since_ = now;
    changed = tried_ = false, pending_ = true, last_write_ = now;
}
bool DcSaveFile::Pass(std::vector<uint8_t>* pass)
{
    if (!pass || pass->size() < size_ || std::equal(good_.begin(), good_.end(), pass->begin())) return false;
    return (!whole_ || whole_(*pass)) && Store(*pass, false);
}

void DcSaveFile::Tick(const std::vector<uint8_t>& data, bool& changed, uint64_t now, std::vector<uint8_t>* pass)
{
    See(changed, now);
    if (!pending_ || now < not_before_) return;
    if (now >= last_write_ + QUIET)
    {
        if (Store(data, false))
        {
            pending_ = false;
            if (pass) pass->clear();
        }
        else not_before_ = now + AGAIN, tried_ = true;
    }
    else if (now >= busy_since_ + BUSY) Pass(pass), busy_since_ = now;
}

bool DcSaveFile::Flush(const std::vector<uint8_t>& data, bool& changed, uint64_t now)
{
    See(changed, now);
    if (!pending_) return true;
    if (!Store(data, now < last_write_ + QUIET)) return false;
    pending_ = false;
    return true;
}

void DcSaveFile::Abandon(std::vector<uint8_t>& data, bool& changed, std::vector<uint8_t>* pass)
{
    if (!changed && (!pending_ || tried_)) return;
    if (!Pass(pass) && !locked_ && data.size() >= size_)
    {
        const fs::path to = Beside(".unfinished");
        const bool ok = Put(to, std::vector<uint8_t>(data.begin(), data.begin() + ptrdiff_t(size_)));
        Say(ok ? "the program was stopped in the middle of saving; the last good file stays, this state was put beside it" : "can't write", to);
    }
    if (pass) pass->clear();
    if (good_.size() == size_) std::copy(good_.begin(), good_.end(), data.begin());
    pending_ = changed = false;
}
