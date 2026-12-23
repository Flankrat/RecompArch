// SPDX-License-Identifier: GPL-3.0-or-later
// dc_saves.h: a memory unit's contents, or the settings memory, as a file on the player's disk.
//
// THE RULE: at every moment there is one whole file with the player's saves, whatever goes wrong.
//   - A game writes a save block by block. Nothing goes to the disk before it has been quiet for half a
//     second of console time, and a memory unit whose tables contradict each other never replaces a good
//     file: it goes beside it (.unfinished).
//   - The new contents are written to a second file, read back and compared; only then does that file take
//     the old one's name, in one step.
//   - The file as it was at the start of the session is kept (.bak) before the first change.
//   - A file that can't be read as what it should be is never overwritten: it is moved aside (.damaged), and
//     if that doesn't work either, nothing is saved, and the log says so.
// The files are plain images, as other emulators keep them (.vmu / .bin, 128 KB). The memory itself may be longer
// (the machine keeps a few spare bytes behind some): only its first `size` bytes are saved and loaded, and it stays
// where it is, because others hold its address. A file that is a link stays one: what it points to is written.
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Do the tables of a memory unit's file system fit together? (each file's chain of blocks as long as the
// directory says, inside the unit, and no block in two files). False for one that isn't formatted.
bool DcVmu_Whole(const std::vector<uint8_t>& data);

class DcSaveFile
{
public:
    using Check = bool (*)(const std::vector<uint8_t>&);
    // `whole`: null when any contents are good
    DcSaveFile(std::filesystem::path path, size_t size, Check whole, std::function<void(const std::string&)> log)
        : path_(Real(std::move(path))), size_(size), whole_(whole), log_(std::move(log)) {}

    // The file's contents into `data` (made as long as `size` if it is shorter); false (data unchanged) when there is none, or none that is usable.
    bool Load(std::vector<uint8_t>& data);
    // Once a picture or so; `now` begins at 0 again when the console starts again. `changed`: something was written since the last call; it is taken back.
    void Tick(const std::vector<uint8_t>& data, bool& changed, uint64_t now);
    // The game ends. If it wrote only a moment ago the file from before stays beside the new one (.before).
    // False: something the player may want isn't on the disk; it was logged.
    bool Flush(const std::vector<uint8_t>& data, bool& changed, uint64_t now);

private:
    static std::filesystem::path Real(std::filesystem::path path);
    std::filesystem::path Beside(const char* ending) const;
    bool Put(const std::filesystem::path& to, const std::vector<uint8_t>& data);       // whole or not at all
    bool Copy(const std::filesystem::path& to);                                        // of the present file
    bool Store(const std::vector<uint8_t>& data, bool keep_before);
    void Say(const std::string& line, const std::filesystem::path& file);

    std::filesystem::path path_;
    size_t size_;
    Check whole_;
    std::function<void(const std::string&)> log_;
    bool locked_ = false;           // a file we can't read and can't move: hands off
    bool old_whole_ = true;         // the present file's tables (or there is none)
    bool pending_ = false, backed_up_ = false;
    uint64_t last_write_ = 0, not_before_ = 0;
};
