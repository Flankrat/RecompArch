// SPDX-License-Identifier: GPL-3.0-or-later
// A player's figure file while it is on the emulated portal or base (figures.h). The figure is held in
// memory. What the game changes goes into the file at once: written beside it, put on the disk, then
// renamed over it, so the file is whole at every moment. Nothing else writes it: a figure that the game
// didn't change comes off without touching the file.
//
// If a write fails (a full disk, a stick pulled out), the old file stays, the player is told once, and the
// figure keeps the progress: it is tried again at the game's next write and when the figure comes off.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class FigureFile
{
public:
    // told: called when a write fails (false), and when one works again (true). On the thread that wrote, so it
    // must not ask this file anything.
    using Told = std::function<void(bool saved)>;

    // Reads a file as a figure of this size. nullptr, and why in words for the player: it can't be opened for
    // writing, or it is no figure (LooksRight). Then nothing is changed.
    static std::shared_ptr<FigureFile> Open(const std::filesystem::path& path, size_t figureSize, Told told, std::string& why);
    // Whether data is laid out as the tag in a figure is: a tag's first block is never one byte all over, and every
    // sector ends in access bits that are there twice, once inverted. (A dump may have only 00 or FF there: not read.)
    // Tells it from other files; nothing in the figure is read.
    static bool LooksRight(const std::vector<uint8_t>& data, size_t figureSize);

    void Read(size_t at, void* to, size_t size) const;
    // The game's write: into the figure, and into the file if that changed anything
    void Write(size_t at, const void* from, size_t size);
    // Writes what isn't in the file yet. False: it still isn't
    bool Save();
    bool Written() const;   // by the game, since it was put on
    // Whether the game wrote to it less than this long ago (a save is many writes, one after the other)
    bool WrittenWithin(std::chrono::milliseconds time) const;
    // Gives up what couldn't be written
    void Forget();
    bool Is(const std::filesystem::path& other) const;   // the same file, whatever name leads to it

private:
    bool Store();   // (under m_lock)

    mutable std::mutex m_lock;
    std::filesystem::path m_path;
    std::vector<uint8_t> m_data;   // the whole file, with what may be behind the figure
    Told m_told;
    bool m_changed = false, m_failed = false, m_written = false;
    std::chrono::steady_clock::time_point m_lastWrite;   // (once m_written)
};
