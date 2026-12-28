// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a player's Wii U file or folder is, without decrypting or unpacking anything. Only the standard library, so that the
// hub (install/rom_games.cpp's row) and the family can both use it. The same checks and sentences as tools/cafe_library.py.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace cafe
{
// A Wii U program or library: a big-endian PowerPC ELF file with Nintendo's own ABI number and file type
inline bool IsRpl(const uint8_t* file, size_t size)
{
    return size >= 0x34 && !std::memcmp(file, "\x7F" "ELF\x01\x02\x01\xCA\xFE", 9) && file[0x10] == 0xFE && file[0x11] == 0x01 && file[0x12] == 0 && file[0x13] == 0x14;
}
// The program itself (.rpx), not one of its libraries (.rpl): the last section tells what the file is (type 0x80000004; its
// word at 0x34 are flags, 2: a program). That section is never packed.
inline bool IsRpx(const uint8_t* file, size_t size)
{
    if (!IsRpl(file, size)) return false;
    const auto word = [&](uint64_t at) { return at + 4 <= size ? (uint32_t)file[at] << 24 | (uint32_t)file[at + 1] << 16 | (uint32_t)file[at + 2] << 8 | file[at + 3] : 0; };
    const uint32_t table = word(0x20), entrySize = word(0x2C) & 0xFFFF, count = word(0x30) >> 16;
    if (entrySize != 0x28 || !count) return false;
    const uint64_t last = (uint64_t)table + (uint64_t)(count - 1) * entrySize;
    return word(last + 4) == 0x80000004 && (word((uint64_t)word(last + 0x10) + 0x34) & 2);
}
// What a file that isn't a program is, after "this isn't a Wii U game: it is "; null: not known
inline const char* InsteadOfRpx(const uint8_t* file, size_t size)
{
    if (size < 4) return nullptr;
    if (!std::memcmp(file, "WUHB", 4)) return "a .wuhb bundle, which can't be played yet; take the program's .rpx file";
    if (!std::memcmp(file, "WUX0", 4)) return "an image of a disc, which is encrypted";
    if (IsRpl(file, size) && !IsRpx(file, size)) return "a library of a program (.rpl), not the program itself (.rpx)";
    return nullptr;
}

inline std::string LowerCase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return text;
}
// The entry of a folder with this name, however it is spelled (dumps differ; Linux tells them apart); empty: none
inline std::filesystem::path Within(const std::filesystem::path& folder, const char* name)
{
    std::error_code e;
    if (std::filesystem::exists(folder / name, e)) return folder / name;
    for (std::filesystem::directory_iterator it(folder, e), end; !e && it != end; it.increment(e))
        if (LowerCase(it->path().filename().string()) == name) return it->path();
    return {};
}
// The text of an element of the console's small XML files (code/app.xml, code/cos.xml, meta/meta.xml); "" if it isn't there
inline std::string XmlText(const std::filesystem::path& file, const std::string& element)
{
    std::error_code e;
    if (!std::filesystem::is_regular_file(file, e)) return {};       // (reading a folder of that name throws)
    std::ifstream in(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    size_t at = 0;
    for (;; at++)
    {
        at = text.find('<' + element, at);
        if (at == std::string::npos) return {};
        const char after = at + element.size() + 1 < text.size() ? text[at + element.size() + 1] : 0;
        if (after == '>' || after == ' ' || after == '\t' || after == '\r' || after == '\n') break;      // (not <longname_en> for "longname")
    }
    const size_t begin = text.find('>', at), end = begin == std::string::npos ? begin : text.find('<', begin);
    if (end == std::string::npos || text[begin - 1] == '/') return {};
    std::string value = text.substr(begin + 1, end - begin - 1);
    static const struct { const char* name; char c; } kNames[] = { { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' }, { "&amp;", '&' } };
    for (const auto& n : kNames)
        for (size_t k = 0; (k = value.find(n.name, k)) != std::string::npos; k++) value.replace(k, std::strlen(n.name), 1, n.c);
    return value;
}

// How many folders up from a .rpx its game's own folder is, for a decrypted game (<game>/code/<program>.rpx, <game>/content,
// <game>/meta): 2. 0: the file lies by itself, as homebrew does. The folder is a game's only if code/ holds the console's own
// description of the program, or content/ lies beside it.
inline int FoldersUp(const std::filesystem::path& file)
{
    std::error_code e;
    const std::filesystem::path code = std::filesystem::absolute(file, e).lexically_normal().parent_path();
    if (e || LowerCase(code.filename().string()) != "code") return 0;
    const bool described = std::filesystem::is_regular_file(Within(code, "cos.xml"), e) || std::filesystem::is_regular_file(Within(code, "app.xml"), e);
    return described || std::filesystem::is_directory(Within(code.parent_path(), "content"), e) ? 2 : 0;
}
// The program that a game starts with, given one of those in its code folder: the one that cos.xml names; if that isn't there (an update
// names its own, and the dump has the game's), the largest
inline std::filesystem::path MainProgram(const std::filesystem::path& file)
{
    const auto text = [](const std::filesystem::path& p) { const std::u8string u = p.u8string(); return LowerCase(std::string(u.begin(), u.end())); };
    std::error_code e;
    const std::filesystem::path code = std::filesystem::absolute(file, e).lexically_normal().parent_path();
    std::string named = LowerCase(XmlText(Within(code, "cos.xml"), "argstr"));
    named.resize(std::min(named.size(), named.find(' ')));       // (its arguments come behind it)
    std::filesystem::path largest = file;
    uintmax_t most = 0;
    for (std::filesystem::directory_iterator it(code, e), end; !e && it != end; it.increment(e))
    {
        std::error_code none;
        if (text(it->path().extension()) != ".rpx" || !it->is_regular_file(none)) continue;
        if (text(it->path().filename()) == named) return it->path();
        const uintmax_t size = it->file_size(none);
        if (!none && (size > most || (size == most && it->path() < largest))) largest = it->path(), most = size;
    }
    return largest;
}
// What the console gives a program when it starts it, after the program's name: the words of code/cos.xml's argstr
// ("game.rpx --option"). program: the .rpx that starts; a line that names another one isn't its own.
inline std::vector<std::string> ArgumentsOf(const std::string& line, const std::string& program)
{
    std::istringstream words(line);
    std::string word;
    if (!(words >> word)) return {};
    const size_t slash = word.find_last_of('/');
    if (slash != std::string::npos) word.erase(0, slash + 1);
    const std::string start = LowerCase(program);
    if (start.ends_with(".rpx") && LowerCase(word) != start) return {};
    std::vector<std::string> found;
    while (words >> word) found.push_back(word);
    return found;
}
// The same for a copy without cos.xml, where the game goes wrong without them; title: meta.xml's. Twilight Princess HD takes
// itself for a developer's version unless it is told otherwise, and then shows its own load meter over every picture.
inline std::vector<std::string> ArgumentsWithoutCos(uint64_t title)
{
    // (US, Europe, Japan; an update's title differs in the upper half)
    for (const uint32_t zelda : { 0x1019E500u, 0x1019E600u, 0x1019C800u })
        if ((uint32_t)title == zelda) return { "--nodevelop" };
    return {};
}
// Where the parts of a program lie, given what was picked: its folder, its code folder, or a .rpx (alone, or in a code folder)
struct ProgramFolder
{
    std::filesystem::path code, content, meta;      // empty: it has none
    uint64_t title = 0;                             // app.xml's title_id
    std::string name;                               // meta.xml's English name (one line), or ""
    std::vector<std::string> arguments;             // for the program, after its name
};
inline uint64_t TitleIn(const std::filesystem::path& file)
{
    const std::string id = XmlText(file, "title_id");
    return !id.empty() && id.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos && id.size() <= 16 ? std::stoull(id, nullptr, 16) : 0;
}
inline ProgramFolder FindParts(const std::filesystem::path& picked)
{
    ProgramFolder found;
    std::error_code e;
    std::filesystem::path top = std::filesystem::absolute(picked, e).lexically_normal();
    if (!top.has_filename()) top = top.parent_path();
    if (!std::filesystem::is_directory(top, e)) top = top.parent_path();
    if (LowerCase(top.filename().string()) == "code") top = top.parent_path();
    found.code = Within(top, "code");
    if (!std::filesystem::is_directory(found.code, e)) found.code.clear();
    // (without a code folder beside it, a folder that happens to be called content is still the program's: a .rpx with its files)
    found.content = Within(top, "content");
    if (!std::filesystem::is_directory(found.content, e)) found.content.clear();
    found.meta = Within(top, "meta");
    if (!found.code.empty())
    {
        found.title = TitleIn(Within(found.code, "app.xml"));
        const std::filesystem::path start = Within(found.code, "cos.xml");
        if (std::filesystem::is_regular_file(start, e)) found.arguments = ArgumentsOf(XmlText(start, "argstr"), picked.filename().string());
        else if (!found.meta.empty()) found.arguments = ArgumentsWithoutCos(TitleIn(Within(found.meta, "meta.xml")));
    }
    if (!found.meta.empty()) found.name = XmlText(Within(found.meta, "meta.xml"), "longname_en");
    std::replace_if(found.name.begin(), found.name.end(), [](char c) { return (unsigned char)c < 0x20; }, ' ');
    return found;
}
}
