// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether a disc's files can be installed at all, asked once their total size is known and before
// the first one is written. A damaged image's file table can add up to far more than a disc holds
// (many entries over the same data): copying that would fill the drive before it failed.
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>

// More than any GameCube, Wii, Xbox or Xbox 360 disc holds (8.5 GB), also for one whose table
// lists some files several times
constexpr uint64_t kInstallMaxBytes = 32ull << 30;

// dest: where the files go (it need not exist yet). false with error: too much, or no room.
// most: more than any disc of this kind holds
inline bool Install_RoomFor(const std::filesystem::path& dest, uint64_t bytes, std::string& error, uint64_t most = kInstallMaxBytes)
{
    const auto gb = [](uint64_t n) { return std::format("{:.1f} GB", (double)n / (double)(1ull << 30)); };
    if (bytes > most)
    {
        error = "the image's file table is damaged: its files add up to " + gb(bytes) + ", more than a disc holds";
        return false;
    }
    // the nearest folder above dest that is there: the drive the files go to
    std::error_code ec;
    std::filesystem::path at = std::filesystem::absolute(dest, ec);
    while (!ec && !std::filesystem::exists(at, ec) && at.has_relative_path()) at = at.parent_path();
    const std::filesystem::space_info space = std::filesystem::space(at, ec);
    // (a drive that doesn't say how big it is: the copy finds out)
    if (ec || space.capacity == 0 || space.capacity == static_cast<std::uintmax_t>(-1)) return true;
    if (space.available >= bytes) return true;
    // ("cannot write": install.cpp InstallXbox tells a full drive from a bad image by it)
    error = "cannot write the game's files: they need " + gb(bytes) + " and the drive has " + gb(space.available) + " free";
    return false;
}
