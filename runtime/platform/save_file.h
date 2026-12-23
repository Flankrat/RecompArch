// SPDX-License-Identifier: GPL-3.0-or-later
// Writing a whole save file so that the old one survives any failure: the bytes go to
// "<file>.tmp", the .tmp file is closed and checked, and only then renamed over the file.
//
// Why the close matters: a file stream keeps the last bytes of a write in its buffer (on
// Windows the tail of every large write, size % 4096) and hands them to the system only when
// the stream is flushed or closed. On a full disk (or a network drive, or a quota) it is that
// last step that fails. A stream that is only destroyed swallows the error, so the cut .tmp
// file looked fine and was renamed over the good save: the save was lost without a word.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

// Test aid (tools/gci_test): when set and it returns true for a .tmp file, that file's close
// counts as failed, as if its last bytes had not fit on the disk. Nothing else sets it.
inline bool (*g_saveFileFailClose)(const std::filesystem::path& tmp) = nullptr;

// Writes bytes to path through path.tmp and a rename. False when any step failed: then the
// .tmp file is removed, the old file at path is untouched, and error (when given) says which
// step failed and why. The caller must tell the player: the save is not on the disk.
inline bool SaveFile_Replace(const std::filesystem::path& path, const void* bytes, size_t size,
                             std::string* error = nullptr)
{
    namespace fs = std::filesystem;
    fs::path tmp = path;
    tmp += ".tmp";
    const auto fail = [&](const char* step) {
        if (error) *error = step;
        // (a cut .tmp file is never left to be taken for the save. Only a file or a link is removed:
        // a folder of that name is somebody else's, and fs::remove would delete it when empty)
        std::error_code ignored;
        const fs::file_status st = fs::symlink_status(tmp, ignored);
        if (fs::is_regular_file(st) || fs::is_symlink(st)) fs::remove(tmp, ignored);
        return false;
    };
    {
        // a folder (or anything else that isn't a file) under the .tmp name: fail, leave it alone
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(tmp, ec);
        if (fs::exists(st) && !fs::is_regular_file(st) && !fs::is_symlink(st))
            return fail("the temporary file's name is taken by a folder or something else that isn't a file");
    }
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return fail("the temporary file could not be created");
        if (size) f.write(static_cast<const char*>(bytes), static_cast<std::streamsize>(size));
        if (!f) return fail("the save could not be written (is the disk full?)");
        f.close();   // hands the buffered last bytes to the system: this is where a full disk shows
        if (f.fail() || (g_saveFileFailClose && g_saveFileFailClose(tmp)))
            return fail("the end of the save could not be written (is the disk full?)");
    }
    // the file is whole: check its size before it replaces the old one
    std::error_code ec;
    const uintmax_t written = fs::file_size(tmp, ec);
    if (ec || written != size) return fail("the written file is shorter than the save");
    fs::rename(tmp, path, ec);   // (replaces the old file in one step, also on Windows)
    if (ec) return fail("the new file could not replace the old one");
    return true;
}

inline bool SaveFile_Replace(const std::filesystem::path& path, const std::vector<uint8_t>& bytes,
                             std::string* error = nullptr)
{
    return SaveFile_Replace(path, bytes.data(), bytes.size(), error);
}
