// SPDX-License-Identifier: GPL-3.0-or-later
// The player's names for Disney Infinity figures (figure_names.h).
#include "figure_names.h"
#include "../../platform/platform.h"
#include "../../platform/save_file.h"

#include <algorithm>
#include <fstream>
#include <map>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kIdDigits = 14;
fs::path NamesFile() { return Platform_UserDir() / "infinity_names.txt"; }

bool IsId(const std::string& s)
{
    return s.size() == kIdDigits && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// The file's lines that say something (read each time: it is small, and only looked at when a figure
// is put on or named)
std::map<std::string, std::string> Read()
{
    std::map<std::string, std::string> names;
    std::ifstream f(NamesFile(), std::ios::binary);
    for (std::string line; std::getline(f, line);)
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string id = line.substr(0, kIdDigits);
        if (IsId(id) && line.size() > kIdDigits + 1 && line[kIdDigits] == ' ') names[id] = line.substr(kIdDigits + 1);
    }
    return names;
}
}   // namespace

std::string FigureNames_Id(const fs::path& figureFile)
{
    unsigned char id[kIdDigits / 2] = {};
    std::ifstream f(figureFile, std::ios::binary);
    if (!f.read((char*)id, sizeof(id)) || std::all_of(std::begin(id), std::end(id), [](unsigned char b) { return b == 0; })) return {};
    std::string hex;
    for (unsigned char b : id) hex += "0123456789abcdef"[b >> 4], hex += "0123456789abcdef"[b & 15];
    return hex;
}

std::string FigureNames_Get(const std::string& id)
{
    const auto names = Read();
    const auto it = names.find(id);
    return it == names.end() ? std::string() : it->second;
}

bool FigureNames_Set(const std::string& id, const std::string& name)
{
    if (!IsId(id)) return false;
    auto names = Read();
    // (one line each: no line ends in a name)
    std::string kept;
    for (char c : name)
        if (c != '\n' && c != '\r') kept += c;
    if (kept.empty()) names.erase(id);
    else names[id] = kept;
    std::string text;
    for (const auto& [i, n] : names) text += i + " " + n + "\n";
    return SaveFile_Replace(NamesFile(), text.data(), text.size());
}
