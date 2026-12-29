// SPDX-License-Identifier: GPL-3.0-or-later
// A memory card file from before saves were .gci files (memcard/<ID>_A.raw), whose saves are moved into the folder once. Afterwards it
// is renamed to <ID>_A.raw.converted (.converted2 and so on if that name is taken) and kept.
//
// It must never be read again after that: a save the game has deleted meanwhile would come back. When it can't be renamed, because
// another program has it open or it is write-protected, <ID>_A.raw.moved is written beside it, which names the file by its size and
// contents. While that fits, the card file isn't read, only the rename is tried again. A card file put there later has other contents
// and is read. Only this header (exi.cpp uses it, tools/gci_test checks it).
#pragma once

#include "platform/save_file.h"
#include "platform/utf8_path.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace gci
{
class OldCard
{
public:
    // Looks for the file. True: `card` (as big as the card is) holds what it begins with, and its saves have to be moved
    bool Open(const std::filesystem::path& raw, std::vector<uint8_t>& card, std::vector<std::string>& notes)
    {
        namespace fs = std::filesystem;
        *this = OldCard();
        std::error_code ec;
        const fs::path mark = Beside(raw, ".moved");
        if (!fs::exists(raw, ec))
        {
            if (!ec) fs::remove(mark, ec);   // (the player took the card file away)
            return false;
        }
        std::string is;
        if (!Read(raw, card, is))
        {
            notes.push_back(PathToUtf8(raw.filename()) + " can't be read now (does another program use it?); tried again at the next start");
            return false;
        }
        m_raw = raw;
        m_is = is;
        std::vector<uint8_t> was;
        SaveFile_Read(mark, was);
        m_marked = std::string(was.begin(), was.end()) == is;
        m_done = m_marked;
        return !m_marked;
    }
    void Ignore() { *this = OldCard(); }   // it is no card: left as it is

    bool There() const { return !m_raw.empty(); }          // it has the old name still
    bool Moved() const { return !There() || m_done; }      // every save of it is in the folder
    std::string Name() const { return PathToUtf8(m_raw.filename()); }

    // Every save of it is in the folder: gives it its other name. False: it can't be renamed yet; call this again later. The notes
    // say so once
    bool Finish(std::vector<std::string>& notes, int wait_ms)
    {
        namespace fs = std::filesystem;
        if (!There()) return true;
        m_done = true;
        std::error_code ec;
        fs::path to = Beside(m_raw, ".converted");
        for (int i = 2; fs::exists(fs::symlink_status(to, ec)); i++) to = Beside(m_raw, ".converted" + std::to_string(i));
        std::string why;
        if (SaveFile_Rename(m_raw, to, &why, wait_ms))
        {
            fs::remove(Beside(m_raw, ".moved"), ec);
            notes.push_back("moved the saves of " + Name() + " into the folder; the old file is now " + PathToUtf8(to.filename()));
            *this = OldCard();
            return true;
        }
        const bool before = m_marked;
        if (!m_marked) m_marked = SaveFile_Replace(Beside(m_raw, ".moved"), m_is.data(), m_is.size(), nullptr, { .wait_ms = 0 });
        if (!m_told || before != m_marked)
            notes.push_back("the saves of " + Name() + " are in the folder, but the old file can't be renamed yet (" + why + "); " +
                            (m_marked ? "it is noted in " + Name() + ".moved that it isn't to be read again"
                                      : "it would be read again at the next start, and saves deleted until then would come back"));
        m_told = true;
        return false;
    }

private:
    static std::filesystem::path Beside(std::filesystem::path p, const std::string& ending) { return p += ending; }

    // The file's size and a sum over all of it (FNV-1a), as text
    static bool Read(const std::filesystem::path& raw, std::vector<uint8_t>& card, std::string& is)
    {
        std::FILE* f = SaveFile_Open(raw, "rb");
        for (int i = 0; !f && i < 20; i++)   // (a virus scanner has it for a moment)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            f = SaveFile_Open(raw, "rb");
        }
        if (!f) return false;
        std::vector<uint8_t> part(1 << 16);
        uint64_t size = 0, sum = 0xCBF29CE484222325ull;
        while (const size_t n = std::fread(part.data(), 1, part.size(), f))
        {
            for (size_t i = 0; i < n; i++)
            {
                sum = (sum ^ part[i]) * 0x100000001B3ull;
                if (size + i < card.size()) card[size + i] = part[i];
            }
            size += n;
        }
        const bool whole = !std::ferror(f);
        std::fclose(f);
        char text[64];
        std::snprintf(text, sizeof text, "%llu %016llx\n", (unsigned long long)size, (unsigned long long)sum);
        is = text;
        return whole;
    }

    std::filesystem::path m_raw;    // empty: nothing to do
    std::string m_is;
    bool m_done = false;            // its saves are all in the folder
    bool m_marked = false;          // and the next start knows it
    bool m_told = false;
};
}   // namespace gci
