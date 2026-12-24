// SPDX-License-Identifier: GPL-3.0-or-later
#include "report_names.h"
#include "install/releases.h"
#include "install/rom_games.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
bool Separator(char c) { return c == '/' || c == '\\'; }
// (a byte of a letter outside ASCII counts as part of a word)
bool Word(char c) { return std::isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; }

// Every place where name stands in text by itself, or, inPath, as a whole folder name
void Replace(std::string& text, const std::string& name, const std::string& with, bool inPath)
{
    if (name.empty() || name == with) return;
    for (size_t at = 0; (at = text.find(name, at)) != std::string::npos;)
    {
        const char before = at ? text[at - 1] : '\n', after = at + name.size() < text.size() ? text[at + name.size()] : '\n';
        const bool whole = inPath ? Separator(before) && (Separator(after) || !Word(after)) : !Word(before) && !Word(after);
        if (whole) text.replace(at, name.size(), with);
        at += whole ? with.size() : 1;
    }
}

// The endings only game files have: ".gb"
std::vector<std::string> Endings()
{
    std::vector<std::string> out;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        std::istringstream in(c->extensions);
        for (std::string e; in >> e;)
            if (e != ".bin" && e != ".exe" && e != ".iso" && e != ".cue" && e != ".img" && e != ".zip" && e != ".elf") out.push_back(e);
    }
    return out;
}

// Game files named in the text: their names become "<file>"; the result is those names' titles
std::vector<std::string> HideFiles(std::string& text)
{
    std::vector<std::string> titles;
    for (const std::string& ending : Endings())
        for (size_t at = 0; at + ending.size() <= text.size(); at++)
        {
            if (text[at] != '.' || (at + ending.size() < text.size() && Word(text[at + ending.size()])) ||
                !std::equal(ending.begin(), ending.end(), text.begin() + at, [](char a, char b) { return a == std::tolower((unsigned char)b); }))
                continue;
            // back to where the name begins: a path's last part, or after a quote or "<words>: " in a log line
            size_t from = at;
            while (from && at - from < 250 && !Separator(text[from - 1]) && !std::strchr("\"\n\r\t<>|", text[from - 1]) &&
                   !(text[from - 1] == ' ' && from > 1 && text[from - 2] == ':'))
                from--;
            if (from == at || at - from >= 250) continue;
            std::string title = text.substr(from, at - from);
            title.resize(std::min({ title.size(), title.find('('), title.find('[') }));
            while (!title.empty() && title.back() == ' ') title.pop_back();
            titles.push_back(title);
            text.replace(from, at - from, "<file>");
            at = from + 6 + ending.size() - 1;
        }
    return titles;
}
}   // namespace

std::string ReportNames_Game(const std::string& id)
{
    const RomConsole* c = RomConsole_OfId(id);
    return c ? std::string(c->name) + " game (" + id + ")" : std::string();
}

std::vector<ReportRom> ReportNames_Installed(const fs::path& userDir)
{
    std::vector<ReportRom> out;
    std::error_code ec, ec2;
    for (auto game = fs::directory_iterator(userDir / "games", ec); !ec && game != fs::directory_iterator(); game.increment(ec))
        for (auto data = fs::directory_iterator(game->path() / "game", ec2); !ec2 && data != fs::directory_iterator(); data.increment(ec2))
            if (RomInfo rom; Rom_ReadInstall(data->path(), rom))
            {
                const std::u8string folder = game->path().filename().u8string();
                out.push_back({ rom.id, rom.title, std::string(folder.begin(), folder.end()) });
            }
    // (the longest first: one name can be the start of another)
    std::sort(out.begin(), out.end(), [](const ReportRom& a, const ReportRom& b) { return a.title.size() > b.title.size(); });
    return out;
}

std::string ReportNames_Hide(const std::string& text, const std::vector<ReportRom>& roms)
{
    std::string out = text;
    std::vector<std::string> files = HideFiles(out);
    for (const ReportRom& r : roms)
    {
        Replace(out, r.folder, r.id, true);
        if (r.title.size() > 2) Replace(out, r.title, r.id, false);
    }
    std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const std::string& title : files)
        if (title.size() > 2) Replace(out, title, "<file>", false);
    return out;
}
