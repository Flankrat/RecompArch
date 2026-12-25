// SPDX-License-Identifier: GPL-3.0-or-later
// dc_saves.h: a memory unit's contents, or the settings memory, as a file on the player's disk.
//
// THE RULE: at every moment there is one whole file with the player's saves, whatever goes wrong.
//   - A game writes a save block by block, and nothing says when it is through. Nothing goes to the disk before it has
//     been quiet for half a second of console time, and a memory unit whose tables contradict each other never replaces
//     a good file: it goes beside it (.unfinished).
//   - A program that never is quiet that long is saved every five seconds, as the memory unit was when the program last
//     began to write something again that it had just written (DcVmu::pass): there one save ends and the next one begins.
//   - Before a stop, a reset or a pause the console runs on until the save is through (dc_family.cpp). What isn't then is
//     thrown away and never put over the good file; a stop leaves it beside it (.unfinished).
//   - The new contents are written to a second file, which takes the old one's name in one step (platform/save_file.h).
//     Where another program doesn't let that happen, they wait beside the save and take its place at the next start.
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
    // There is a file, but it can't be read now: the game mustn't start as if there were none, and nothing will be saved
    bool Locked() const { return locked_; }
    // Every millisecond or so; `now` begins at 0 again when the console starts again. `changed`: something was written since the last call; it is taken back.
    // `pass`: the last contents with whole saves of a program that saves all the time (DcVmu::pass), or null. It is emptied once
    // something newer is stored.
    void Tick(const std::vector<uint8_t>& data, bool& changed, uint64_t now, std::vector<uint8_t>* pass = nullptr);
    // Is everything written on the disk? Before a stop, reset or pause Tick goes on being called until then, or until nobody waits any longer.
    bool Through() const { return !pending_ || tried_; }
    // Somebody waits: a save that is over is written at once, however short ago the last one failed. One try for each save: what
    // still can't take its place waits beside the file (platform/save_file.h), and waiting longer wouldn't change that
    void Hurry() { if (!tried_) not_before_ = 0; }
    // Then, for a pause: `pass` is saved, and the rest goes on waiting (the program may never come back from it)
    void Meanwhile(uint64_t now, std::vector<uint8_t>* pass) { if (pending_ && !tried_) Pass(pass), busy_since_ = now; }
    // Or, for a stop or a reset: of what isn't through only `pass` is saved, and `data` is as in the file again. Without a
    // `pass` the state is left beside the file. A save that was over and only couldn't take its place stays as it is: `pass` is older.
    void Abandon(std::vector<uint8_t>& data, bool& changed, std::vector<uint8_t>* pass = nullptr);
    // The program has ended by itself, so nothing more comes. If it wrote only a moment ago the file from before stays beside the
    // new one (.before). False: something the player may want isn't on the disk; it was logged.
    bool Flush(const std::vector<uint8_t>& data, bool& changed, uint64_t now);
    // How long ago the last write was
    uint64_t Quiet(uint64_t now) const { return now - last_write_; }

private:
    static std::filesystem::path Real(std::filesystem::path path);
    void See(bool& changed, uint64_t now);
    bool Pass(std::vector<uint8_t>* pass);                                      // stored, if there is a new one
    std::filesystem::path Beside(const char* ending) const;
    bool Put(const std::filesystem::path& to, const std::vector<uint8_t>& data, std::string* why = nullptr);       // whole or not at all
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
    bool tried_ = false;            // what is pending was over and written, but couldn't take its place
    uint64_t last_write_ = 0, not_before_ = 0, busy_since_ = 0;     // busy_since_: when it was quiet, or stored, for the last time
    std::vector<uint8_t> good_;     // what is in the file, or was in the memory when there was none
};
